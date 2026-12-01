# Development-only test; plays short tones in two isolated native fixture processes.
# No microphone, desktop loopback, installed OBS changes, or plugin runtime helper.
param([string]$EvidenceDirectory="",[string]$RuntimeDirectory="",[string]$PluginPath="",[ValidateSet("full","scope","matching","sync","native-sync","levels","drift")][string]$Mode="full",[switch]$DumpOnFailure)
$ErrorActionPreference='Stop'
$amwcRoot=Split-Path -Parent $PSScriptRoot
$amwcEvidence=if($EvidenceDirectory){[IO.Path]::GetFullPath($EvidenceDirectory)}else{Join-Path $amwcRoot ('validation/runs/audio-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))}
New-Item -ItemType Directory -Path $amwcEvidence -Force | Out-Null
$amwcLogName=if($Mode -eq 'full'){'integration'}else{'integration-'+$Mode}
$amwcRunName=if($Mode -eq 'full'){'run.json'}else{'run-'+$Mode+'.json'}
if (-not $RuntimeDirectory) {
    $RuntimeDirectory = & (Join-Path $PSScriptRoot 'test-runtime.ps1')
}
$amwcRuntime = (Resolve-Path -LiteralPath $RuntimeDirectory).Path
$amwcObsVersion = (Get-Item -LiteralPath (Join-Path $amwcRuntime 'bin/64bit/obs.dll')).VersionInfo.ProductVersion
$amwcBin=Join-Path $amwcRuntime 'bin/64bit'
$amwcFixtureExe=Join-Path $amwcRoot 'build/windows/Release/amwc-window-fixture.exe'
$amwcDll=if($PluginPath){[IO.Path]::GetFullPath($PluginPath)}else{Join-Path $amwcRoot 'build/windows/Release/app-multiwindow-capture.dll'}
$amwcHostDir=Join-Path $amwcEvidence ('host-'+$Mode)
$amwcTest=Join-Path $amwcHostDir 'amwc-audio-integration.exe'
$amwcDumpExe=Join-Path $amwcRoot 'build/windows/Release/amwc-hang-dump.exe'
if($DumpOnFailure -and -not (Test-Path -LiteralPath $amwcDumpExe)){throw 'DumpOnFailure requires the amwc-hang-dump build target'}
$amwcDumpResult=$null
function Save-AmwcFailure([string]$Reason) {
 # Only the process created below, whose handle remains open. Never inspect the
 # user's OBS; collection is opt-in and may perturb timings after the failure.
 $amwcDumpDirectory=Join-Path $amwcEvidence ($amwcLogName+'-thread-dumps')
 $amwcCapture=@{Reason=$Reason;HostPid=$amwcProcess.Id;Directory=$amwcDumpDirectory;TimingPerturbed=$true}
 $amwcCollector=$null
 try {
  $amwcCollector=Start-Process -FilePath $amwcDumpExe -ArgumentList $amwcProcess.Id,('"'+$amwcDumpDirectory+'"') -WindowStyle Hidden -RedirectStandardOutput (Join-Path $amwcEvidence ($amwcLogName+'-dump.txt')) -RedirectStandardError (Join-Path $amwcEvidence ($amwcLogName+'-dump.err')) -PassThru
  if(-not $amwcCollector.WaitForExit(30000)){throw 'Dump collector timed out; partial evidence retained'}
  $amwcCapture.ExitCode=$amwcCollector.ExitCode
 } catch { $amwcCapture.Error=$_.Exception.Message }
 finally {
  if($amwcCollector -and -not $amwcCollector.HasExited){$amwcCollector.Kill(); [void]$amwcCollector.WaitForExit(10000)}
  [IO.File]::WriteAllText((Join-Path $amwcEvidence ($amwcLogName+'-dump.json')),($amwcCapture|ConvertTo-Json),[Text.UTF8Encoding]::new($false))
 }
 return $amwcCapture
}
# OBS finds its muxer beside the host executable. Stage both in the evidence directory.
New-Item -ItemType Directory -Path $amwcHostDir -Force | Out-Null
Copy-Item -LiteralPath (Join-Path $amwcBin 'obs-ffmpeg-mux.exe') -Destination $amwcHostDir -Force
Copy-Item -LiteralPath (Join-Path $amwcRoot 'build/windows/Release/amwc-audio-integration.exe') -Destination $amwcTest -Force
$amwcSavedPath=$env:PATH
$amwcRootFixture=$null; $amwcUnrelated=$null; $amwcProcess=$null
try {
$env:PATH=$amwcBin+';'+$env:PATH
$amwcRootFixture=Start-Process -FilePath $amwcFixtureExe -ArgumentList '--audio-test' -WindowStyle Hidden -PassThru
$amwcUnrelated=Start-Process -FilePath $amwcFixtureExe -ArgumentList '--audio-test','--tone-hz','1511' -WindowStyle Hidden -PassThru
 Start-Sleep -Seconds 2
 $amwcArguments=@(('"'+$amwcRuntime+'"'),('"'+$amwcDll+'"'),$amwcRootFixture.Id,$amwcUnrelated.Id,('"'+$amwcEvidence+'"'))
 if($Mode -ne "full" -or $DumpOnFailure){$amwcArguments+=$Mode}
 if($DumpOnFailure){$amwcArguments+=35}
 $amwcProcess=Start-Process -FilePath $amwcTest -WorkingDirectory $amwcBin -ArgumentList $amwcArguments -WindowStyle Hidden -RedirectStandardOutput (Join-Path $amwcEvidence ($amwcLogName+'.txt')) -RedirectStandardError (Join-Path $amwcEvidence ($amwcLogName+'.err')) -PassThru
 $amwcDeadline=[Diagnostics.Stopwatch]::StartNew()
 while(-not $amwcProcess.WaitForExit(500)) {
  if($DumpOnFailure -and -not $amwcDumpResult) {
   $amwcFailure=Get-Content -LiteralPath (Join-Path $amwcEvidence ($amwcLogName+'.err')) -ErrorAction Stop | Select-String -SimpleMatch 'AMWC_AUDIO_FAILURE_HOLD' | Select-Object -First 1
   if($amwcFailure){$amwcDumpResult=Save-AmwcFailure $amwcFailure.Line}
  }
  if($amwcDeadline.Elapsed.TotalSeconds -ge 600) {
   if($DumpOnFailure -and -not $amwcDumpResult){$amwcDumpResult=Save-AmwcFailure 'Audio integration deadline exceeded'}
   $amwcProcess.Kill(); throw 'Audio integration timed out'
  }
 }
 $amwcSummary=@{ObsVersion=$amwcObsVersion;ExitCode=$amwcProcess.ExitCode;PluginSha256=(Get-FileHash -LiteralPath $amwcDll -Algorithm SHA256).Hash;Mode=$Mode;Scope='OBS built-in application audio; unique fixture titles distinguish process trees; same-title isolation is not guaranteed';AudioFileVerdict='Requires analyze-audio.py';InstalledObsChanged=$false;DumpOnFailure=[bool]$DumpOnFailure;DumpCapture=$amwcDumpResult}
 [IO.File]::WriteAllText((Join-Path $amwcEvidence $amwcRunName),($amwcSummary|ConvertTo-Json),[Text.UTF8Encoding]::new($false))
 Write-Output "AUDIO_INTEGRATION_EXIT $($amwcProcess.ExitCode)"
 Get-Content -LiteralPath (Join-Path $amwcEvidence ($amwcLogName+'.err')) -Tail 5
 Select-String -LiteralPath (Join-Path $amwcEvidence ($amwcLogName+'.txt')) -Pattern '^PASS|^RECORDED|^AUDIO_RESOURCES'
 if($amwcProcess.ExitCode -ne 0){throw 'Audio runtime failed; keep evidence and inspect logs'}
 } finally {
 $amwcCleanupErrors=@()
 try {
  if($amwcProcess -and -not $amwcProcess.HasExited){
   try { $amwcProcess.Kill(); if(-not $amwcProcess.WaitForExit(10000)){throw 'Test host did not exit after termination'} }
   catch { $amwcCleanupErrors += $_.Exception.Message }
  }
  foreach($amwcFixture in @($amwcRootFixture,$amwcUnrelated)) {
   if($amwcFixture -and -not $amwcFixture.HasExited){
    try {
     $amwcStop=Start-Process -FilePath $amwcFixtureExe -ArgumentList '--stop',$amwcFixture.Id -WindowStyle Hidden -PassThru -Wait
     if($amwcStop.ExitCode -ne 0 -and -not $amwcFixture.HasExited){throw 'Fixture stop request failed'}
     if(-not $amwcFixture.WaitForExit(10000)){
      $amwcFixture.Kill(); [void]$amwcFixture.WaitForExit(10000)
      throw 'Fixture required forced termination'
     }
    } catch { $amwcCleanupErrors += $_.Exception.Message }
   }
  }
 } finally { $env:PATH=$amwcSavedPath }
 if($amwcCleanupErrors.Count){throw ('Test cleanup failed: '+($amwcCleanupErrors -join '; '))}
}
# Do not leak a previous analyzer/native command's failure into this invocation.
exit 0
