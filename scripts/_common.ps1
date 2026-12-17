<#
.SYNOPSIS
    Shared helpers for Hero Ping Pong VR scripts (dot-source: . "$PSScriptRoot\_common.ps1").
    No user-specific paths, serials or IPs: everything is resolved from env vars / PATH / parameters.
#>

Set-StrictMode -Version Latest

$script:RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$script:PackageName = "com.heropingpong.vr"          # must match applicationId in app/build.gradle.kts
$script:LaunchActivity = "android.app.NativeActivity"

function Get-AndroidSdkRoot {
    foreach ($candidate in @($env:ANDROID_HOME, $env:ANDROID_SDK_ROOT,
                             $(if ($env:LOCALAPPDATA) { Join-Path $env:LOCALAPPDATA "Android\Sdk" }))) {
        if ($candidate -and (Test-Path -LiteralPath $candidate)) { return $candidate }
    }
    return $null
}

function Resolve-Adb {
    $sdk = Get-AndroidSdkRoot
    if ($sdk) {
        $exe = Join-Path $sdk "platform-tools\adb.exe"
        if (Test-Path -LiteralPath $exe) { return $exe }
    }
    $onPath = Get-Command adb -ErrorAction SilentlyContinue
    if ($onPath) { return $onPath.Source }
    throw "adb not found. Install Android SDK Platform-Tools and set ANDROID_HOME or add adb to PATH."
}

# Returns the serial of the single target device. If several devices are attached,
# -Serial (or $env:ANDROID_SERIAL) is required so we never deploy to the wrong headset.
function Select-AdbDevice {
    param(
        [Parameter(Mandatory = $true)][string]$Adb,
        [string]$Serial
    )
    if (-not $Serial -and $env:ANDROID_SERIAL) { $Serial = $env:ANDROID_SERIAL }

    $lines = & $Adb devices
    if ($LASTEXITCODE -ne 0) { throw "'adb devices' failed with exit code $LASTEXITCODE." }

    $ready = @()
    $notReady = @()
    foreach ($line in $lines) {
        if ($line -match '^(\S+)\s+(device|unauthorized|offline|no permissions.*)$') {
            if ($Matches[2] -eq 'device') { $ready += $Matches[1] } else { $notReady += "$($Matches[1]) ($($Matches[2]))" }
        }
    }

    if ($Serial) {
        if ($ready -contains $Serial) { return $Serial }
        throw "Requested device '$Serial' is not connected/authorized. Ready: $($ready -join ', ')"
    }
    if ($ready.Count -eq 0) {
        $hint = if ($notReady.Count) { " Not ready: $($notReady -join ', ') (accept the USB debugging prompt in the headset)." } else { "" }
        throw "No authorized Quest/Android device detected via adb.$hint"
    }
    if ($ready.Count -gt 1) {
        throw "Multiple devices attached ($($ready -join ', ')). Re-run with -Serial <serial> or set ANDROID_SERIAL."
    }
    return $ready[0]
}
