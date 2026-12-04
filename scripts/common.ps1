# Shared by the scripts in this folder. Not meant to be run by itself.

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

$ProjectRoot = Split-Path -Parent $PSScriptRoot
$ModuleMeshCoreDir = Join-Path $ProjectRoot "firmware\meshcore"
$BuildDir = Join-Path $ProjectRoot "build"

# The firmware variants: how the app talks to the module.
$Environments = @{
    ble = "heltec_v4_companion_radio_ble_det"
    usb = "heltec_v4_companion_radio_usb_det"
}

function Resolve-MeshCorePath {
    param([string]$Requested)
    if ($Requested) {
        return [System.IO.Path]::GetFullPath($Requested)
    }
    return (Join-Path $ProjectRoot "meshcore")
}

# Reads firmware/meshcore/VERSION: "name = value" lines.
function Get-PinnedMeshCore {
    $pinned = @{}
    foreach ($line in Get-Content (Join-Path $ModuleMeshCoreDir "VERSION")) {
        if ($line -match "^\s*([a-z]+)\s*=\s*(\S+)\s*$") {
            $pinned[$Matches[1]] = $Matches[2]
        }
    }
    foreach ($name in "repository", "tag", "commit") {
        if (-not $pinned.ContainsKey($name)) {
            throw "firmware\meshcore\VERSION has no '$name' line"
        }
    }
    return $pinned
}

function Find-Tool {
    param([string]$Name, [string]$Fallback, [string]$Hint)
    $command = Get-Command $Name -ErrorAction SilentlyContinue
    if ($command) {
        return $command.Source
    }
    if ($Fallback -and (Test-Path $Fallback)) {
        return $Fallback
    }
    throw "$Name was not found. $Hint"
}

function Find-Git {
    return Find-Tool "git" $null "Install Git for Windows: https://git-scm.com/download/win"
}

function Find-PlatformIO {
    return Find-Tool "pio" (Join-Path $env:USERPROFILE ".platformio\penv\Scripts\pio.exe") `
        "Install PlatformIO Core: https://docs.platformio.org/en/latest/core/installation/"
}

# PlatformIO's own Python: it has the serial port library that flashing needs.
function Find-PlatformIOPython {
    $python = Join-Path $env:USERPROFILE ".platformio\penv\Scripts\python.exe"
    if (-not (Test-Path $python)) {
        throw "PlatformIO's Python was not found at $python. Install PlatformIO Core first."
    }
    return $python
}

# Runs a program and stops the script when it fails.
# (The parameter names are unusual on purpose: the script block sees them, and they must
# not hide a variable of the calling script that it uses.)
function Invoke-Checked {
    param([string]$CheckedName, [scriptblock]$CheckedBlock)
    & $CheckedBlock
    if ($LASTEXITCODE -ne 0) {
        throw "$CheckedName failed (exit code $LASTEXITCODE)"
    }
}

# Runs a program for its exit code only; whatever it prints is dropped.
function Test-Succeeds {
    param([scriptblock]$CheckedBlock)
    $previous = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        & $CheckedBlock 2>&1 | Out-Null
    } finally {
        $ErrorActionPreference = $previous
    }
    return ($LASTEXITCODE -eq 0)
}
