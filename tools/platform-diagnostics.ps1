# SPDX-License-Identifier: GPL-2.0-or-later
# Opt-in helpers for the standalone recorder. No policy writes or driver IOCTLs.
function Get-PlatformProviderDefinitions {
    # Names/GUIDs/keyword categories come from installed public event manifests.
    # The DTT participant can use ESIF even when newer IPF providers exist.
    @(
        [pscustomobject]@{Name='IpfCoreEtwProvider';Id='f7d67706-0bb1-47dd-86fc-6293d1ec3cf4';Mask='0x1'},
        [pscustomobject]@{Name='IpfUmdfEtwProvider';Id='b21b9a34-05a7-451c-a5f6-397213012c62';Mask='0x1'},
        [pscustomobject]@{Name='IpfSvcEtwProvider';Id='b622598b-f2cd-412a-a37e-0977f9b0240d';Mask='0x1'},
        [pscustomobject]@{Name='EsifUmdf2EtwProvider';Id='3f51786b-b787-4b2f-84fc-272b76348f6d';Mask='0x4880003'}
    )
}
function Get-PlatformProviderMetadata {
    foreach($definition in Get-PlatformProviderDefinitions) {
        $metadata=$null
        $row=[ordered]@{name=$definition.Name;id=$definition.Id;requestedMask=$definition.Mask;available=$false;error=$null;keywords=@();events=@()}
        try {
            $metadata=New-Object Diagnostics.Eventing.Reader.ProviderMetadata($definition.Name)
            if($metadata.Id.ToString() -ne $definition.Id){throw 'Registered provider GUID differs from the expected manifest.'}
            $row.keywords=@($metadata.Keywords | ForEach-Object {[ordered]@{name=$_.Name;value=$_.Value}})
            $availableMask=[uint64]0
            foreach($keyword in $metadata.Keywords){if($keyword.Value -gt 0){$availableMask=$availableMask -bor [uint64]$keyword.Value}}
            $requested=[Convert]::ToUInt64($definition.Mask.Substring(2),16)
            if(($availableMask -band $requested) -ne $requested){throw 'Required keyword categories are not advertised by this provider.'}
            $row.events=@($metadata.Events | ForEach-Object {
                [ordered]@{id=$_.Id;version=$_.Version;template=$_.Template}
            })
            $row.available=$true
        } catch {$row.error=$_.Exception.Message}
        finally {if($metadata){$metadata.Dispose()}}
        [pscustomobject]$row
    }
}
function Add-PlatformTraceProviders([string]$ProfilePath, [object[]]$Providers, [string]$SessionId) {
    $selected=@($Providers | Where-Object {$_.available})
    if(-not $selected.Count){return 0}
    if($SessionId -notmatch '^[A-Za-z0-9-]+$'){throw 'Invalid session identifier'}
    $profile=New-Object Xml.XmlDocument
    $profile.PreserveWhitespace=$true; $profile.Load($ProfilePath)
    if($profile.SelectSingleNode('//EventCollector[@Id="AMWCPlatformEvents"]')){throw 'Platform providers already added.'}
    $parent=$profile.SelectSingleNode('/WindowsPerformanceRecorder/Profiles')
    $destination=$profile.SelectSingleNode('//Profile[@Id="AMWCSchedulingPower.Light.Memory"]/Collectors')
    if(-not $parent -or -not $destination){throw 'Expected the maintained Power profile.'}
    $collector=$profile.CreateElement('EventCollector');$collector.SetAttribute('Id','AMWCPlatformEvents');$collector.SetAttribute('Name','AMWC Platform '+$SessionId)
    foreach($setting in @(@('BufferSize','512'),@('Buffers','32'))) {
        $n=$profile.CreateElement($setting[0]);$n.SetAttribute('Value',$setting[1]);$collector.AppendChild($n) | Out-Null
    }
    $parent.InsertBefore($collector,$profile.SelectSingleNode('//SystemProvider')) | Out-Null
    $reference=$profile.CreateElement('EventCollectorId');$reference.SetAttribute('Value','AMWCPlatformEvents')
    $list=$profile.CreateElement('EventProviders');$reference.AppendChild($list) | Out-Null
    $index=0
    foreach($item in $selected) {
        $ident='AMWCPlatform'+$index; ++$index
        $provider=$profile.CreateElement('EventProvider');$provider.SetAttribute('Id',$ident);$provider.SetAttribute('Name',([Guid]$item.id).ToString())
        $provider.SetAttribute('Level','5');$provider.SetAttribute('NonPagedMemory','true');$provider.SetAttribute('Strict','true')
        $keywords=$profile.CreateElement('Keywords');$keyword=$profile.CreateElement('Keyword');$keyword.SetAttribute('Value',$item.requestedMask)
        $keywords.AppendChild($keyword) | Out-Null;$provider.AppendChild($keywords) | Out-Null
        $parent.InsertBefore($provider,$profile.SelectSingleNode('//Profile')) | Out-Null
        $ref=$profile.CreateElement('EventProviderId');$ref.SetAttribute('Value',$ident);$list.AppendChild($ref) | Out-Null
    }
    $destination.AppendChild($reference) | Out-Null;$profile.Save($ProfilePath)
    return $selected.Count
}
function Initialize-PlatformPowerApi {
    if('AmwcPlatformPower' -as [type]){return}
    # Windows SDK: SYSTEM_POWER_STATUS / GetSystemPowerStatus; public powrprof API.
    Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class AmwcPlatformPower {
 [StructLayout(LayoutKind.Sequential)]
 public struct Status {
  public byte ACLineStatus, BatteryFlag, BatteryLifePercent, SystemStatusFlag;
  public uint BatteryLifeTime, BatteryFullLifeTime;
 }
 [DllImport("kernel32.dll", SetLastError=true)]
 [return: MarshalAs(UnmanagedType.Bool)]
 public static extern bool GetSystemPowerStatus(out Status status);
 [DllImport("powrprof.dll")]
 public static extern uint PowerGetEffectiveOverlayScheme(out Guid scheme);
}
"@
}
function Read-PlatformPowerStatus {
    $status=New-Object AmwcPlatformPower+Status
    if(-not [AmwcPlatformPower]::GetSystemPowerStatus([ref]$status)) {
        return [ordered]@{available=$false;error=[Runtime.InteropServices.Marshal]::GetLastWin32Error()}
    }
    [ordered]@{available=$true;acLineStatus=$status.ACLineStatus;batteryFlags=$status.BatteryFlag;
        batteryPercent=if($status.BatteryLifePercent -eq 255){$null}else{[int]$status.BatteryLifePercent};
        batterySaver=$status.SystemStatusFlag;note='ACLineStatus 255 and BatteryFlag 255 mean unknown. This is not an adapter wattage/PD-contract/rail measurement.'}
}
function Write-PlatformHeartbeat([string]$Directory, [Diagnostics.Stopwatch]$Clock, [hashtable]$State) {
    $begin=$Clock.Elapsed.TotalSeconds
    if($State.ContainsKey('lastElapsed') -and $begin-$State.lastElapsed -lt 1){return}
    $started=[DateTime]::UtcNow
    $power=Read-PlatformPowerStatus
    $elapsed=$Clock.Elapsed.TotalSeconds;$received=[DateTime]::UtcNow
    $gap=if($State.ContainsKey('lastElapsed')){($elapsed-$State.lastElapsed)*1000}else{$null}
    $row=[ordered]@{startedUtc=$started.ToString('o');receivedUtc=$received.ToString('o');elapsed=$elapsed;
        readDurationMs=($elapsed-$begin)*1000;gapMs=$gap;late=($null -ne $gap -and $gap -gt 1500);power=$power}
    $line=$row | ConvertTo-Json -Depth 4 -Compress
    $encoding=New-Object Text.UTF8Encoding($false);$bytes=$encoding.GetByteCount($line)+2
    if(-not $State.ContainsKey('writer') -or $State.bytes+$bytes -gt 524288) {
        if($State.ContainsKey('writer')){$State.writer.Dispose();$State.part=($State.part+1)%4}else{$State.part=0}
        $State.writer=New-Object IO.StreamWriter((Join-Path $Directory ('platform-heartbeat-'+$State.part+'.jsonl')),$false,$encoding);$State.bytes=0
    }
    $State.writer.WriteLine($line);$State.writer.Flush();$State.bytes+=$bytes;$State.lastElapsed=$elapsed
}
function Close-PlatformHeartbeat([hashtable]$State) {
    if($State.ContainsKey('writer')){$State.writer.Dispose();$State.Remove('writer')}
}
function Invoke-PlatformRead([scriptblock]$Read) {
    $start=[DateTime]::UtcNow;$clock=[Diagnostics.Stopwatch]::StartNew()
    try {$data=@(& $Read);$status=if($data.Count){'observed'}else{'no-data'};$errorText=$null}
    catch {$data=@();$status='unavailable';$errorText=$_.Exception.Message}
    [ordered]@{startedUtc=$start.ToString('o');completedUtc=[DateTime]::UtcNow.ToString('o');elapsedMs=$clock.Elapsed.TotalMilliseconds;status=$status;error=$errorText;data=$data}
}
function Save-PlatformContext([string]$Path, [switch]$IncludeDevicePaths) {
    if(Test-Path -LiteralPath $Path){throw 'Refusing to overwrite platform context.'}
    $result=[ordered]@{readOnly=$true}
    $result.power=Invoke-PlatformRead {
        $power=Read-PlatformPowerStatus
        if(-not $power.available){throw ('GetSystemPowerStatus failed: '+$power.error)}
        $power
    }
    $result.overlay=Invoke-PlatformRead {
        $scheme=[Guid]::Empty;$status=[AmwcPlatformPower]::PowerGetEffectiveOverlayScheme([ref]$scheme)
        if($status -ne 0){throw ('PowerGetEffectiveOverlayScheme status '+$status)}
        [ordered]@{effectiveOverlay=$scheme.ToString()}
    }
    $result.bios=Invoke-PlatformRead {Get-CimInstance Win32_BIOS -OperationTimeoutSec 3 -ErrorAction Stop | Select-Object Manufacturer,SMBIOSBIOSVersion,ReleaseDate}
    $result.platform=Invoke-PlatformRead {Get-CimInstance Win32_ComputerSystem -OperationTimeoutSec 3 -ErrorAction Stop | Select-Object Manufacturer,Model}
    $result.thermalZones=Invoke-PlatformRead {
        Get-CimInstance -Namespace root/wmi -ClassName MSAcpi_ThermalZoneTemperature -OperationTimeoutSec 3 -ErrorAction Stop |
            Select-Object InstanceName,CurrentTemperature,CriticalTripPoint,PassiveTripPoint,ActiveTripPoint,SamplingPeriod,ThermalStamp
    }
    $result.thermalUnits='ACPI thermal values are tenths of kelvin; zero/missing threshold is unspecified, not 0 Celsius. These zones need not expose CPU/VR/skin sensors.'
    $result.platformDrivers=Invoke-PlatformRead {
        Get-CimInstance Win32_PnPSignedDriver -Filter "DeviceName LIKE '%Innovation Platform%' OR DeviceName LIKE '%Dynamic Tuning%' OR DeviceName LIKE '%ASUS System Control%'" -OperationTimeoutSec 3 -ErrorAction Stop |
            Select-Object DeviceName,DeviceID,DriverVersion,DriverDate,Manufacturer
    }
    if($IncludeDevicePaths) {
        $result.pciDevicePaths=Invoke-PlatformRead {
            $nodes=@(Get-CimInstance Win32_PnPEntity -Filter "PNPDeviceID LIKE 'PCI%'" -OperationTimeoutSec 3 -ErrorAction Stop)
            $selected=@($nodes | Select-Object -First 128)
            $properties=@();$propertyErrors=@()
            if($selected.Count) {
                $properties=@(Get-PnpDeviceProperty -InstanceId @($selected.PNPDeviceID) -KeyName DEVPKEY_Device_BiosDeviceName,DEVPKEY_Device_Children,DEVPKEY_Device_LocationPaths -ErrorAction SilentlyContinue -ErrorVariable propertyErrors |
                    Select-Object InstanceId,KeyName,Data)
            }
            [ordered]@{deviceCount=$nodes.Count;capped=($nodes.Count -gt 128);devices=@($selected | Select-Object Name,PNPDeviceID,PNPClass);
                properties=$properties;propertyErrors=@($propertyErrors | Select-Object -First 8 | ForEach-Object {$_.ToString()})}
        }
    }
    $result.unavailableDirectMeasurements=@('TCC activation offset and Tau','ICCmax / PL4 and source of EDP/Other','CEP / VR voltage droop and rail current','Psys and USB-C adapter PD contract','OEM skin/VR sensor thresholds and policy arbitration inputs')
    $result.limitation='No raw MSR/EC/SMBus/driver-private access. Optional vendor text may supply some missing fields; presence must be verified in the resulting trace.'
    $result | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $Path -Encoding UTF8
}
function Save-PlatformEventLogs([string]$Path, [DateTime]$StartUtc, [DateTime]$EndUtc) {
    if(Test-Path -LiteralPath $Path){throw 'Refusing to overwrite platform events.'}
    $sources=@(
        @('System','Microsoft-Windows-WHEA-Logger'),@('System','Microsoft-Windows-Kernel-Power'),
        @('System','Microsoft-Windows-Kernel-Processor-Power'),@('System','Microsoft-Windows-UserModePowerService'),
        @('System','Display'),@('System','stornvme'),@('System','storahci'),@('System','disk'),
        @('System','Microsoft-Windows-DriverFrameworks-UserMode'),
        @('Application','IPF'),@('Application','IPFUF'),@('Application','IPFUMDF'),@('Application','IPFSVCHOST'),
        @('Application','DPTFTCS'),@('Application','DPTFHELPER')
    )
    $groups=@(foreach($source in $sources) {
        $status='observed';$errorText=$null;$events=@();$capped=$false
        try {
            $records=@(Get-WinEvent -FilterHashtable @{LogName=$source[0];ProviderName=$source[1];StartTime=$StartUtc;EndTime=$EndUtc} -MaxEvents 257 -ErrorAction Stop)
            $capped=$records.Count -gt 256
            $events=@($records | Select-Object -First 256 | ForEach-Object {
                $xml=$_.ToXml();$message=$_.Message;$cut=$xml.Length -gt 16384 -or $message.Length -gt 8192
                if($xml.Length -gt 16384){$xml=$xml.Substring(0,16384)}
                if($message.Length -gt 8192){$message=$message.Substring(0,8192)}
                [ordered]@{utc=$_.TimeCreated.ToUniversalTime().ToString('o');id=$_.Id;level=$_.LevelDisplayName;recordId=$_.RecordId;message=$message;xml=$xml;textTruncated=$cut}
            })
        } catch {
            $errorText=$_.Exception.Message
            $status=if($_.FullyQualifiedErrorId -like 'NoMatchingEventsFound*'){'no-events'}else{'unavailable'}
        }
        [ordered]@{log=$source[0];provider=$source[1];status=$status;error=$errorText;capped=$capped;events=$events}
    })
    [ordered]@{startUtc=$StartUtc.ToString('o');endUtc=$EndUtc.ToString('o');collectedUtc=[DateTime]::UtcNow.ToString('o');groups=$groups;
        limitation='Existing event channels only; no channel was enabled. No matching events does not prove absence of a hardware or policy fault.'} |
        ConvertTo-Json -Depth 9 | Set-Content -LiteralPath $Path -Encoding UTF8
}
