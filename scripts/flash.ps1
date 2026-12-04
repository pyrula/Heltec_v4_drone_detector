<#
.SYNOPSIS
    Writes the firmware built by build.ps1 to a Heltec V4 over USB.

.DESCRIPTION
    Without -Full only the application is written (flash address 0x10000). That is the
    way to update a module that already runs MeshCore: its settings, contacts, channels
    and the detector's stored data stay.

    With -Full the complete image is written from address 0: bootloader, partition table
    and application. Use it for a module that runs something else or is empty, NOT to
    update a module that already runs MeshCore: the image also overwrites the chip's small
    settings area (NVS), which holds the Bluetooth pairings among other things. The file
    system with MeshCore's own data (identity, contacts, channels) is not written to.

    If the module does not answer after flashing, press its RST button once.
    If flashing cannot start: hold PRG (BOOT), press RST, release PRG, and run again.

.PARAMETER Port
    The serial port of the module, e.g. COM3.

.PARAMETER Variant
    ble (default) or usb: which build to write. See build.ps1.

.PARAMETER Full
    Write the complete image instead of the application only.

.PARAMETER File
    Write this file instead of the one from the 'build' folder. With -Full it must be a
    complete image.

.EXAMPLE
    .\scripts\flash.ps1 -Port COM3
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$Port,
    [ValidateSet("ble", "usb")]
    [string]$Variant = "ble",
    [switch]$Full,
    [string]$File
)

. "$PSScriptRoot\common.ps1"

$python = Find-PlatformIOPython
if (-not $File) {
    $suffix = if ($Full) { "_full" } else { "" }
    $File = Join-Path $BuildDir "heltec_v4_detector_$Variant$suffix.bin"
}
if (-not (Test-Path $File)) {
    throw "$File does not exist. Build it first: scripts\build.cmd -Variant $Variant"
}
$address = if ($Full) { "0x0" } else { "0x10000" }

Write-Host "Writing $File to $Port at $address ..."
# esptool_s3.py: PlatformIO's esptool with a fix for the ESP32-S3's built-in USB port.
Invoke-Checked "Flashing" {
    & $python (Join-Path $PSScriptRoot "esptool_s3.py") --chip esp32s3 --port $Port --baud 460800 `
        --before default_reset --after hard_reset write_flash $address $File
}

Write-Host ""
Write-Host "Done. The module restarts by itself; if it does not answer, press RST once."
