<#
.SYNOPSIS
    Fetches opendroneid-core-c, the reference implementation of Remote ID, into
    third_party\opendroneid-core-c of this project.

.DESCRIPTION
    Needed only by the test tools: the test transmitter (tools\rid_transmitter) builds its
    Remote ID frames with it, and tools\rid_vectors generates the test vectors of the
    unit tests from it. The detector firmware itself does not use it.
#>
[CmdletBinding()]
param()

. "$PSScriptRoot\..\scripts\common.ps1"

$git = Find-Git
$repository = "https://github.com/opendroneid/opendroneid-core-c.git"
$commit = "9af94af4f55e90636ddf6499ee20db629622e6f3"   # the version the tools were written against
$target = Join-Path $ProjectRoot "third_party\opendroneid-core-c"

if (-not (Test-Path (Join-Path $target ".git"))) {
    Invoke-Checked "git clone" { & $git clone --quiet $repository $target }
}
Invoke-Checked "git checkout" { & $git -C $target -c advice.detachedHead=false checkout --quiet $commit }
Write-Host "opendroneid-core-c $($commit.Substring(0, 8)) in $target"
