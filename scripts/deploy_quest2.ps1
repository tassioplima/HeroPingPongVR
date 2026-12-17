<#
.SYNOPSIS
    Installs the Hero Ping Pong VR APK on a Meta Quest via adb and launches it.
.PARAMETER Serial
    adb serial of the target headset. Required when more than one device is attached
    (or set $env:ANDROID_SERIAL). Never hardcode serials/IPs in this script.
.PARAMETER Variant
    Debug (default) or Release (must be signed: app-release.apk).
.PARAMETER NoLaunch
    Install only, do not start the activity.
.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts\deploy_quest2.ps1 -Serial <serial>
#>
[CmdletBinding()]
param(
    [string]$Serial,
    [ValidateSet("Debug", "Release")]
    [string]$Variant = "Debug",
    [switch]$NoLaunch
)

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "_common.ps1")

Write-Host "=== Hero Ping Pong VR: Deploy to Quest ===" -ForegroundColor Cyan

try {
    $adb = Resolve-Adb
    $device = Select-AdbDevice -Adb $adb -Serial $Serial
} catch {
    Write-Host "Error: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
}
Write-Host "Target device: $device"

$apkName = if ($Variant -eq "Debug") { "app-debug.apk" } else { "app-release.apk" }
$apkPath = Join-Path $RepoRoot ("app\build\outputs\apk\{0}\{1}" -f $Variant.ToLowerInvariant(), $apkName)
if (-not (Test-Path -LiteralPath $apkPath)) {
    Write-Host "Error: APK not found at $apkPath. Run scripts\build_apk.ps1 -Variant $Variant first (Release must be signed)." -ForegroundColor Red
    exit 1
}

Write-Host "Installing $apkPath ..." -ForegroundColor Yellow
& $adb -s $device install -r "$apkPath"
if ($LASTEXITCODE -ne 0) {
    Write-Host "Installation failed (adb exit code $LASTEXITCODE)." -ForegroundColor Red
    exit $LASTEXITCODE
}
Write-Host "Installation successful!" -ForegroundColor Green

if ($NoLaunch) { exit 0 }

Write-Host "Starting $PackageName ..." -ForegroundColor Yellow
& $adb -s $device shell am start -n "$PackageName/$LaunchActivity"
if ($LASTEXITCODE -ne 0) {
    Write-Host "Launch failed (adb exit code $LASTEXITCODE)." -ForegroundColor Red
    exit $LASTEXITCODE
}
exit 0
