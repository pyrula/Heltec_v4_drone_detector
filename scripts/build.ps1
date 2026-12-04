<#
.SYNOPSIS
    Builds the MeshCore companion firmware for the Heltec V4 with the detector module built in.

.DESCRIPTION
    Runs setup.ps1 first (it does nothing when everything is in place), then PlatformIO.
    The results are copied to the folder 'build' of this project:

        heltec_v4_detector_<variant>.bin        the application, for updating a module that
                                                already runs MeshCore (flash.ps1)
        heltec_v4_detector_<variant>_full.bin   bootloader, partition table and application in
                                                one image, for a module with other firmware
                                                (flash.ps1 -Full)

.PARAMETER Variant
    ble   the app connects over Bluetooth: the firmware for normal use
    usb   the app connects over the USB cable: for testing from a PC
    both  (default)

.PARAMETER Clean
    Throw away PlatformIO's intermediate files of the variant first.

.EXAMPLE
    .\scripts\build.ps1 -Variant ble
#>
[CmdletBinding()]
param(
    [ValidateSet("ble", "usb", "both")]
    [string]$Variant = "both",
    [switch]$Clean,
    [string]$MeshCorePath
)

. "$PSScriptRoot\common.ps1"

& "$PSScriptRoot\setup.ps1" -MeshCorePath $MeshCorePath
Write-Host ""

$pio = Find-PlatformIO
$meshcore = Resolve-MeshCorePath $MeshCorePath
$variants = if ($Variant -eq "both") { @("ble", "usb") } else { @($Variant) }
New-Item -ItemType Directory -Force -Path $BuildDir | Out-Null

foreach ($name in $variants) {
    $environment = $Environments[$name]
    Write-Host "=== Building $environment ==="
    if ($Clean) {
        Invoke-Checked "pio clean" { & $pio run -d $meshcore -e $environment -t clean }
    }
    # The module's sources lie outside MeshCore, and PlatformIO puts their object files into
    # one folder that all environments share. An environment would link what another one
    # compiled with other settings (the Bluetooth and the USB firmware lay out MeshCore's data
    # differently) and take it for its own. So the module is compiled anew for every variant.
    $sharedObjects = Join-Path $meshcore ".pio\build\firmware"
    if (Test-Path $sharedObjects) {
        Remove-Item $sharedObjects -Recurse -Force
    }
    Invoke-Checked "pio run" { & $pio run -d $meshcore -e $environment }
    Invoke-Checked "pio mergebin" { & $pio run -d $meshcore -e $environment -t mergebin }

    $output = Join-Path $meshcore ".pio\build\$environment"
    Copy-Item (Join-Path $output "firmware.bin") (Join-Path $BuildDir "heltec_v4_detector_$name.bin") -Force
    Copy-Item (Join-Path $output "firmware-merged.bin") (Join-Path $BuildDir "heltec_v4_detector_${name}_full.bin") -Force
}

Write-Host ""
Write-Host "Built:"
foreach ($name in $variants) {
    foreach ($file in "heltec_v4_detector_$name.bin", "heltec_v4_detector_${name}_full.bin") {
        $item = Get-Item (Join-Path $BuildDir $file)
        Write-Host ("  {0}  ({1:N0} bytes)" -f $item.FullName, $item.Length)
    }
}
Write-Host ""
Write-Host "Next: scripts\flash.cmd -Port COM3 -Variant $($variants[0])"
