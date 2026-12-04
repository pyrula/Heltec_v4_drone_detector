# Starts and stops the Windows mobile hotspot under a test network name (requirement T-03).
#
#   powershell -File hotspot.ps1 status
#   powershell -File hotspot.ps1 start "TELLO-TEST01"   # 2.4 GHz, the name given
#   powershell -File hotspot.ps1 stop                   # hotspot off, original name and band back
#
# "start" keeps the original name and band in logs\hotspot_original.json; "stop" restores
# them and removes that file. The password is never changed.

param(
    [Parameter(Mandatory = $true)][ValidateSet("status", "start", "stop")][string]$Action,
    [string]$Name = "TELLO-TEST01"
)

$ErrorActionPreference = "Stop"
$savedPath = Join-Path $PSScriptRoot "logs\hotspot_original.json"

Add-Type -AssemblyName System.Runtime.WindowsRuntime
[Windows.Networking.Connectivity.NetworkInformation, Windows.Networking.Connectivity, ContentType = WindowsRuntime] | Out-Null
[Windows.Networking.NetworkOperators.NetworkOperatorTetheringManager, Windows.Networking.NetworkOperators, ContentType = WindowsRuntime] | Out-Null

$asTaskMethods = [System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object {
    $_.Name -eq "AsTask" -and $_.GetParameters().Count -eq 1
}
$asTaskForOperation = $asTaskMethods | Where-Object {
    $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1'
} | Select-Object -First 1
$asTaskForAction = $asTaskMethods | Where-Object {
    $_.GetParameters()[0].ParameterType.Name -eq "IAsyncAction"
} | Select-Object -First 1

function Wait-Operation($operation, [Type]$resultType) {
    $task = $asTaskForOperation.MakeGenericMethod($resultType).Invoke($null, @($operation))
    if (-not $task.Wait(20000)) {
        throw "the hotspot did not answer within 20 s"
    }
    return $task.Result
}

function Wait-Action($action) {
    $task = $asTaskForAction.Invoke($null, @($action))
    if (-not $task.Wait(20000)) {
        throw "the hotspot did not answer within 20 s"
    }
}

$profile = [Windows.Networking.Connectivity.NetworkInformation]::GetInternetConnectionProfile()
if ($null -eq $profile) {
    throw "no internet connection: Windows cannot start the hotspot"
}
$manager = [Windows.Networking.NetworkOperators.NetworkOperatorTetheringManager]::CreateFromConnectionProfile($profile)
$resultType = [Windows.Networking.NetworkOperators.NetworkOperatorTetheringOperationResult]

function Show-State {
    $config = $manager.GetCurrentAccessPointConfiguration()
    "hotspot {0}, name `"{1}`", band {2}, clients {3}" -f $manager.TetheringOperationalState, $config.Ssid,
        $config.Band, $manager.ClientCount
}

if ($Action -eq "status") {
    Show-State
    exit 0
}

if ($Action -eq "start") {
    $config = $manager.GetCurrentAccessPointConfiguration()
    if (-not (Test-Path $savedPath)) {
        New-Item -ItemType Directory -Force (Split-Path $savedPath) | Out-Null
        @{ Ssid = $config.Ssid; Band = [string]$config.Band } | ConvertTo-Json | Set-Content -Path $savedPath -Encoding UTF8
    }
    $band24 = [Windows.Networking.NetworkOperators.TetheringWiFiBand]::TwoPointFourGigahertz
    if (-not $config.IsBandSupported($band24)) {
        throw "this WiFi adapter cannot run the hotspot on 2.4 GHz"
    }
    $config.Ssid = $Name
    $config.Band = $band24
    Wait-Action ($manager.ConfigureAccessPointAsync($config))
    $result = Wait-Operation ($manager.StartTetheringAsync()) $resultType
    "start: $($result.Status) $($result.AdditionalErrorMessage)"
    Show-State
    exit 0
}

# stop: hotspot off, then the original name and band back
if ($manager.TetheringOperationalState -ne "Off") {
    $result = Wait-Operation ($manager.StopTetheringAsync()) $resultType
    "stop: $($result.Status) $($result.AdditionalErrorMessage)"
}
if (Test-Path $savedPath) {
    $original = Get-Content $savedPath -Raw | ConvertFrom-Json
    $config = $manager.GetCurrentAccessPointConfiguration()
    $config.Ssid = $original.Ssid
    $config.Band = [Windows.Networking.NetworkOperators.TetheringWiFiBand]$original.Band
    Wait-Action ($manager.ConfigureAccessPointAsync($config))
    Remove-Item $savedPath
    "original name and band restored"
}
Show-State
