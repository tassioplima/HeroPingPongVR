<#
.SYNOPSIS
    Deploys Hero Ping Pong VR debug APK to Meta Quest 2 via ADB.
#>

$ErrorActionPreference = "Stop"

$env:ANDROID_HOME = "$env:LOCALAPPDATA\Android\Sdk"
$adb = "$env:ANDROID_HOME\platform-tools\adb.exe"

if (-not (Test-Path $adb)) {
    Write-Host "Error: adb.exe not found at $adb" -ForegroundColor Red
    exit 1
}

Write-Host "=== Hero Ping Pong VR: Deploy to Quest 2 ===" -ForegroundColor Cyan

# Check connected devices
$devicesOutput = & $adb devices
Write-Host $devicesOutput

$deviceLines = $devicesOutput -split "`r?`n" | Where-Object { $_ -match "\bdevice\b" }
if (-not $deviceLines) {
    Write-Host "Error: No authorized Android/Quest 2 device detected via ADB. Please connect your Quest 2 and ensure USB debugging is authorized." -ForegroundColor Red
    exit 1
}

$apkPath = "app\build\outputs\apk\debug\app-debug.apk"
if (-not (Test-Path $apkPath)) {
    Write-Host "Error: APK not found at $apkPath. Please run scripts\build_apk.ps1 first." -ForegroundColor Red
    exit 1
}

Write-Host "Installing APK ($apkPath)..." -ForegroundColor Yellow
& $adb install -r $apkPath

if ($LASTEXITCODE -eq 0) {
    Write-Host "Installation successful!" -ForegroundColor Green
    
    # Start NativeActivity using applicationId from app/build.gradle.kts
    $pkgName = "com.heropingpong.vr"
    Write-Host "Starting application $pkgName..." -ForegroundColor Yellow
    & $adb shell am start -n "$pkgName/android.app.NativeActivity"
} else {
    Write-Host "Installation failed." -ForegroundColor Red
    exit $LASTEXITCODE
}
