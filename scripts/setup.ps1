<#
.SYNOPSIS
    Fetches MeshCore in the version this project is built against and connects the
    detector module to it.

.DESCRIPTION
    1. Clones MeshCore (the release named in firmware\meshcore\VERSION) into the folder
       'meshcore' of this project, or brings an existing clone to that release.
    2. Applies firmware\meshcore\hooks.patch: the three places where MeshCore's companion
       calls the module.
    3. Puts the module's PlatformIO environments into MeshCore's 'variants' folder.

    Safe to run again at any time: what is already in place is left alone.
    The module's sources are not copied; MeshCore builds them from firmware\src.

.PARAMETER MeshCorePath
    Use a MeshCore clone somewhere else instead of <project>\meshcore. It must be on the
    same drive as this project.

.PARAMETER Force
    Allow switching an existing clone to the pinned release even when it has changes of
    its own. Those changes are NOT kept in the files the patch touches.

.EXAMPLE
    .\scripts\setup.ps1
#>
[CmdletBinding()]
param(
    [string]$MeshCorePath,
    [switch]$Force
)

. "$PSScriptRoot\common.ps1"

$git = Find-Git
$pinned = Get-PinnedMeshCore
$meshcore = Resolve-MeshCorePath $MeshCorePath
$patch = Join-Path $ModuleMeshCoreDir "hooks.patch"
$hookedFiles = @("examples/companion_radio/MyMesh.cpp", "examples/companion_radio/MyMesh.h",
                 "examples/companion_radio/DataStore.cpp", "variants/heltec_v4/target.h")
$variantName = "heltec_v4_detector"

# --- 1. MeshCore, in the pinned version ---------------------------------------------

if (-not (Test-Path (Join-Path $meshcore ".git"))) {
    if ((Test-Path $meshcore) -and (Get-ChildItem $meshcore -Force | Select-Object -First 1)) {
        throw "$meshcore exists, is not empty and is not a git clone. Remove it or name another folder."
    }
    Write-Host "Cloning MeshCore $($pinned.tag) into $meshcore ..."
    Invoke-Checked "git clone" {
        & $git -c advice.detachedHead=false clone --depth 1 --branch $pinned.tag $pinned.repository $meshcore
    }
} else {
    $head = (& $git -C $meshcore rev-parse HEAD).Trim()
    if ($head -ne $pinned.commit) {
        # anything changed there besides what this script itself puts in?
        $foreign = @(& $git -C $meshcore status --porcelain | Where-Object {
            $path = $_.Substring(3)
            ($hookedFiles -notcontains $path) -and (-not $path.StartsWith("variants/$variantName"))
        })
        if ($foreign.Count -gt 0 -and -not $Force) {
            throw ("The MeshCore clone at $meshcore is at another version and has changes of its own:`n" +
                   ($foreign -join "`n") + "`nCommit or remove them, or run again with -Force.")
        }
        Write-Host "Switching MeshCore from $($head.Substring(0, 8)) to $($pinned.tag) ..."
        Invoke-Checked "git checkout (undoing the patch)" { & $git -C $meshcore checkout -- $hookedFiles }
        Invoke-Checked "git fetch" {
            & $git -C $meshcore fetch --depth 1 $pinned.repository "refs/tags/$($pinned.tag):refs/tags/$($pinned.tag)"
        }
        Invoke-Checked "git checkout" {
            & $git -C $meshcore -c advice.detachedHead=false checkout --detach $pinned.tag
        }
    }
}

$head = (& $git -C $meshcore rev-parse HEAD).Trim()
if ($head -ne $pinned.commit) {
    throw ("MeshCore is at $head, but $($pinned.tag) is expected to be $($pinned.commit). " +
           "The tag was moved, or VERSION is out of date.")
}
Write-Host "MeshCore $($pinned.tag) ($($head.Substring(0, 8))) in $meshcore"

# --- 2. the hooks -------------------------------------------------------------------

# Is this very patch in place? "It can be taken out again" is not enough: the patch of an
# earlier version of this project is part of a later one and can be taken out of it too.
# In place means: what the files differ by from MeshCore's is this patch and nothing else
# (compared by git's patch id, which does not depend on line numbers or white space). The
# files are not touched by the check, so nothing is compiled anew because of it.
function Test-PatchInPlace {
    if (-not (Test-Succeeds { & $git -C $meshcore apply --reverse --check $patch })) {
        return $false
    }
    $files = $hookedFiles -join " "
    $inPlace = cmd /c "`"$git`" -C `"$meshcore`" diff -- $files | `"$git`" patch-id --stable" 2>$null
    $expected = cmd /c "`"$git`" patch-id --stable < `"$patch`"" 2>$null
    if (-not $inPlace -or -not $expected) {
        return $false
    }
    return ("$inPlace".Split(" ")[0] -eq "$expected".Split(" ")[0])
}

if (Test-Succeeds { & $git -C $meshcore apply --check $patch }) {
    Invoke-Checked "git apply" { & $git -C $meshcore apply $patch }
    Write-Host "Patch applied: $($hookedFiles -join ', ')"
} elseif (Test-PatchInPlace) {
    Write-Host "Patch already applied"
} elseif ((Test-Succeeds { & $git -C $meshcore checkout -- $hookedFiles }) -and
          (Test-Succeeds { & $git -C $meshcore apply --check $patch })) {
    # The patch of another version of this project was in place: those files are only ever
    # changed by this script, so they were put back as MeshCore has them and are patched anew.
    Invoke-Checked "git apply" { & $git -C $meshcore apply $patch }
    Write-Host "Patch renewed: $($hookedFiles -join ', ')"
} else {
    throw ("firmware\meshcore\hooks.patch does not fit this MeshCore. The files it changes were edited, " +
           "or the patch belongs to another MeshCore version.")
}

# --- 3. the PlatformIO environments ---------------------------------------------------

Push-Location $meshcore
try {
    $moduleDir = (Resolve-Path -Relative (Join-Path $ProjectRoot "firmware\src")) -replace "\\", "/"
} finally {
    Pop-Location
}
if ($moduleDir.StartsWith("./")) {
    $moduleDir = $moduleDir.Substring(2)
}
if ($moduleDir -match "^[A-Za-z]:") {
    throw "MeshCore ($meshcore) must be on the same drive as this project: PlatformIO needs a relative path to the module."
}

$template = Get-Content (Join-Path $ModuleMeshCoreDir "variants\$variantName\platformio.ini") -Raw
$configured = [regex]::Replace($template, "(?m)^module_dir\s*=.*$", "module_dir = $moduleDir")
$variantDir = Join-Path $meshcore "variants\$variantName"
New-Item -ItemType Directory -Force -Path $variantDir | Out-Null
[System.IO.File]::WriteAllText((Join-Path $variantDir "platformio.ini"), $configured)
Write-Host "Environments installed: variants\$variantName\platformio.ini (module_dir = $moduleDir)"

Write-Host ""
Write-Host "Ready. Next: scripts\build.cmd"
