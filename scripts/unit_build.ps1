<#
.SYNOPSIS
    Builds the program of the detector unit (ESP32-C5), firmware\unit_c5, and packs it into
    the image the Heltec's firmware carries (build\unit_c5_image.bin).

.DESCRIPTION
    The ESP32-C5 needs a newer PlatformIO and platform than MeshCore is built with. To leave
    that one alone, this script keeps a PlatformIO of its own in <project>\build\c5_tools:
    a Python environment and its own folder for platforms and tool chains. The first run
    downloads them (several hundred megabytes) and takes a while.

    Run it before scripts\build.ps1: a Heltec firmware built with the image in place writes
    the unit's program into the unit by itself.

.PARAMETER Clean
    Build everything anew.

.EXAMPLE
    .\scripts\unit_build.ps1
#>
[CmdletBinding()]
param(
    [switch]$Clean
)

. "$PSScriptRoot\common.ps1"

$toolsDir = Join-Path $ProjectRoot "build\c5_tools"
$venvDir = Join-Path $toolsDir "venv"
$venvPython = Join-Path $venvDir "Scripts\python.exe"
$venvPio = Join-Path $venvDir "Scripts\pio.exe"
$coreVersion = "6.1.18"

if (-not (Test-Path $venvPio)) {
    $python = Find-PlatformIOPython
    Write-Host "Setting up PlatformIO $coreVersion for the unit in $toolsDir ..."
    New-Item -ItemType Directory -Force -Path $toolsDir | Out-Null
    Invoke-Checked "python -m venv" { & $python -m venv $venvDir }
    Invoke-Checked "pip install platformio" { & $venvPython -m pip install --quiet "platformio==$coreVersion" }
}

# its own home: platforms and tool chains of this PlatformIO do not mix with the other one's
$env:PLATFORMIO_CORE_DIR = Join-Path $toolsDir "home"

$unitDir = Join-Path $ProjectRoot "firmware\unit_c5"
if ($Clean) {
    Invoke-Checked "pio run -t clean" { & $venvPio run -d $unitDir -t clean }
}
Invoke-Checked "pio run" { & $venvPio run -d $unitDir }

$output = Join-Path $unitDir ".pio\build\esp32c5_unit"
$binary = Join-Path $output "firmware.bin"
Write-Host ""
Write-Host ("Built: {0}  ({1:N0} bytes)" -f $binary, (Get-Item $binary).Length)

# the image for the Heltec's firmware: everything a fresh unit needs
$bootApp0 = Join-Path $env:PLATFORMIO_CORE_DIR "packages\framework-arduinoespressif32\tools\partitions\boot_app0.bin"
$image = Join-Path $BuildDir "unit_c5_image.bin"
Invoke-Checked "unit_image.py" { & $venvPython "$PSScriptRoot\unit_image.py" $output $bootApp0 $image }
