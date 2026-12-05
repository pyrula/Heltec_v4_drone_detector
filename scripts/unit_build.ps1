<#
.SYNOPSIS
    Builds the program of the detector unit (ESP32-C5), firmware\unit_c5.

.DESCRIPTION
    The ESP32-C5 needs a newer PlatformIO and platform than MeshCore is built with. To leave
    that one alone, this script keeps a PlatformIO of its own in <project>\build\c5_tools:
    a Python environment and its own folder for platforms and tool chains. The first run
    downloads them (several hundred megabytes) and takes a while.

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

$binary = Join-Path $unitDir ".pio\build\esp32c5_unit\firmware.bin"
if (Test-Path $binary) {
    Write-Host ""
    Write-Host ("Built: {0}  ({1:N0} bytes)" -f $binary, (Get-Item $binary).Length)
}
