# Runs tools\alert_watch.py and hides what belongs to neighbours: network names other than
# the test ones (TEST-...), and addresses other than those of the test boards and made-up ones.
#
#   tools\watch_masked.ps1 COM3 14 "guard scan" "tx:COM5:start 20"
#
# Extra names to leave readable: -Keep "Name1","Name2"
# Addresses to leave readable besides the made-up ones of the test transmitter (02:47:55:...):
# -KeepAddressPrefix "02:47:55","AA:BB:CC"   (e.g. the first bytes of the test board's own address)
param(
    [Parameter(Mandatory = $true, Position = 0)][string]$Port,
    [Parameter(Mandatory = $true, Position = 1)][string]$Seconds,
    [Parameter(Position = 2, ValueFromRemainingArguments = $true)][string[]]$Commands,
    [string[]]$Keep = @(),
    [string[]]$KeepAddressPrefix = @('02:47:55')
)

$python = Join-Path $env:USERPROFILE '.platformio\penv\Scripts\python.exe'
$script = Join-Path $PSScriptRoot 'alert_watch.py'

& $python $script $Port $Seconds @Commands 2>&1 | ForEach-Object {
    $line = [string]$_
    $line = [regex]::Replace($line, '"([^"]*)"', {
            param($match)
            $name = $match.Groups[1].Value
            if ($name -like 'TEST-*' -or $Keep -contains $name) {
                return $match.Value
            }
            return '"<name>"'
        })
    $line = [regex]::Replace($line, '([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}', {
            param($match)
            foreach ($prefix in $KeepAddressPrefix) {
                if ($match.Value.ToUpper().StartsWith($prefix.ToUpper())) {
                    return $match.Value
                }
            }
            return 'xx:xx:xx:xx:xx:xx'
        })
    $line
}
