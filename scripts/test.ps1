<#
.SYNOPSIS
    Runs the unit tests of the module on this PC, inside WSL.

.DESCRIPTION
    The tests need a C++ compiler; on Windows the simplest one is g++ in WSL
    (in Ubuntu: sudo apt install g++ git). Neither MeshCore nor a module is needed.
    On Linux or macOS run scripts/run_tests.sh directly.

.PARAMETER Filter
    Only the tests whose name matches, e.g. 'Guard*' or 'Tracker.*'.

.PARAMETER Distro
    The WSL distribution to use; the default one when omitted.

.EXAMPLE
    .\scripts\test.ps1
#>
[CmdletBinding()]
param(
    [string]$Filter,
    [string]$Distro
)

. "$PSScriptRoot\common.ps1"

if (-not (Get-Command wsl -ErrorAction SilentlyContinue)) {
    throw "WSL is not installed. Install it (wsl --install) or run scripts/run_tests.sh on a Linux machine."
}
$distroArguments = if ($Distro) { @("-d", $Distro) } else { @() }
$windowsPath = $ProjectRoot -replace "\\", "/"
$linuxPath = (& wsl @distroArguments wslpath -a $windowsPath).Trim()
if (-not $linuxPath) {
    throw "WSL could not translate the path $ProjectRoot"
}

$bashLine = "bash '$linuxPath/scripts/run_tests.sh'"
if ($Filter) {
    $bashLine += " '$Filter'"
}
Invoke-Checked "The tests" { & wsl @distroArguments -e bash -c $bashLine }
