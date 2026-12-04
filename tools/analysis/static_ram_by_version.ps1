<#
.SYNOPSIS
    Builds the Bluetooth firmware from the module's sources as they were at given commits
    and prints the internal RAM each build takes before it starts (data + bss), with the
    module's largest objects. Also builds MeshCore's own companion, without the module.

.DESCRIPTION
    Internal RAM that is taken statically is missing from the free heap that 'status'
    shows. Comparing versions tells which change took how much.

    The script puts the folder 'firmware' of each commit into the working tree in turn,
    runs scripts\setup.ps1 (which fits the patch of that commit to the MeshCore clone) and
    builds. It refuses to start unless the folder 'firmware' is as committed, and puts it
    back as it was at the end, also after an error. The builds in the folder 'build' are not
    touched; run scripts\build.cmd afterwards if the object files should match again.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File tools\analysis\static_ram_by_version.ps1 v0.1.0 v0.2.0 v0.3.0 HEAD
#>
param(
    [Parameter(Position = 0, ValueFromRemainingArguments = $true)][string[]]$Commits = @("HEAD"),
    [string]$Environment = "heltec_v4_companion_radio_ble_det",
    [string]$StockEnvironment = "heltec_v4_companion_radio_ble",
    [switch]$SkipStock
)

$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$meshcore = Join-Path $root "meshcore"
$pio = Join-Path $env:USERPROFILE ".platformio\penv\Scripts\pio.exe"
$toolchain = Join-Path $env:USERPROFILE ".platformio\packages\toolchain-xtensa-esp32s3\bin"
$sizeTool = Join-Path $toolchain "xtensa-esp32s3-elf-size.exe"
$nmTool = Join-Path $toolchain "xtensa-esp32s3-elf-nm.exe"

function Invoke-Quiet([string]$what, [scriptblock]$command) {
    # warnings of a compiler arrive on the error stream: they are no reason to stop
    $ErrorActionPreference = "Continue"
    $output = & $command 2>&1
    if ($LASTEXITCODE -ne 0) {
        $output | ForEach-Object { "$_" } | Where-Object { $_ -match 'error|Error|FAILED' } |
            Select-Object -First 15 | ForEach-Object { Write-Host $_ }
        throw "$what failed"
    }
}

function Measure-Build([string]$label, [string]$environment) {
    # the module's object files are shared by all environments: none may be left from another build
    $shared = Join-Path $meshcore ".pio\build\firmware"
    if (Test-Path $shared) {
        Remove-Item -Recurse -Force $shared
    }
    Invoke-Quiet "building $label ($environment)" { & $pio run -d $meshcore -e $environment }
    $elf = Join-Path $meshcore ".pio\build\$environment\firmware.elf"

    $data = 0
    $bss = 0
    foreach ($line in (& $sizeTool -A $elf)) {
        if ($line -match '^\.dram0\.data\s+(\d+)') { $data = [int]$Matches[1] }
        if ($line -match '^\.dram0\.bss\s+(\d+)') { $bss = [int]$Matches[1] }
    }

    $objects = @{}
    foreach ($line in (& $nmTool -S -C $elf)) {
        if ($line -match '^[0-9a-f]+ ([0-9a-f]+) [bBdD] (.*)$') {
            $size = [Convert]::ToInt32($Matches[1], 16)
            $name = $Matches[2]
            if ($name -match 'scanner|guard_module|detector_module|guard_|detector_|command_channel|twin|sealed|store|tracker|budget') {
                $objects[$name] = $size
            }
        }
    }
    $largest = $objects.GetEnumerator() | Sort-Object Value -Descending | Select-Object -First 8 |
        ForEach-Object { "{0} {1}" -f $_.Key, $_.Value }

    [pscustomobject]@{
        Build   = $label
        Data    = $data
        Bss     = $bss
        Total   = $data + $bss
        Objects = ($largest -join "; ")
    }
}

Push-Location $root
try {
    if (git status --porcelain -- firmware) {
        throw "The folder 'firmware' has changes: commit or stash them first."
    }
    $results = @()
    try {
        foreach ($commit in $Commits) {
            $short = (git rev-parse --short $commit).Trim()
            Write-Host "--- $commit ($short)"
            Invoke-Quiet "git restore" { git restore --source $commit --staged --worktree firmware }
            Invoke-Quiet "setup" { powershell -NoProfile -ExecutionPolicy Bypass -File scripts\setup.ps1 }
            $results += Measure-Build "$commit ($short)" $Environment
        }
    } finally {
        git restore --source HEAD --staged --worktree firmware
        powershell -NoProfile -ExecutionPolicy Bypass -File scripts\setup.ps1 | Out-Null
        Write-Host "--- working tree and patch are back at HEAD"
    }
    if (-not $SkipStock) {
        Write-Host "--- MeshCore alone ($StockEnvironment)"
        $results += Measure-Build "MeshCore alone" $StockEnvironment
    }

    $results | Format-Table Build, Data, Bss, Total -AutoSize | Out-String -Width 200 | Write-Host
    foreach ($result in $results) {
        Write-Host ("{0}: {1}" -f $result.Build, $result.Objects)
    }
} finally {
    Pop-Location
}
