<#
.SYNOPSIS
    Builds the debug APK for Hero Ping Pong VR using Gradle and Android Studio JBR.
#>

$ErrorActionPreference = "Stop"

$env:JAVA_HOME = "C:\Program Files\Android\Android Studio\jbr"
$env:ANDROID_HOME = "$env:LOCALAPPDATA\Android\Sdk"
$env:ANDROID_SDK_ROOT = $env:ANDROID_HOME

Write-Host "=== Hero Ping Pong VR: Build Debug APK ===" -ForegroundColor Cyan
Write-Host "JAVA_HOME:     $env:JAVA_HOME"
Write-Host "ANDROID_HOME:  $env:ANDROID_HOME"

Set-Location (Split-Path -Parent $MyInvocation.MyCommand.Definition)
Set-Location ".."

if (-not (Test-Path "gradlew")) {
    Write-Host "Error: gradlew not found in project root." -ForegroundColor Red
    exit 1
}

Write-Host "Running Gradle assembleDebug..." -ForegroundColor Yellow
& .\gradlew.bat assembleDebug

if ($LASTEXITCODE -eq 0) {
    Write-Host "Build successful! APK located at: app\build\outputs\apk\debug\app-debug.apk" -ForegroundColor Green
} else {
    Write-Host "Build failed with exit code $LASTEXITCODE" -ForegroundColor Red
    exit $LASTEXITCODE
}
