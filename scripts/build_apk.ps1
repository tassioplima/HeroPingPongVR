<#
.SYNOPSIS
    Builds the Hero Ping Pong VR APK with the Gradle wrapper.
.DESCRIPTION
    Uses existing JAVA_HOME / ANDROID_HOME when set; otherwise falls back to the default
    Android Studio JBR and %LOCALAPPDATA%\Android\Sdk locations. Works from any current
    directory and with paths containing spaces. Exits with Gradle's exit code.
.PARAMETER Variant
    Debug (default) or Release. Release is unsigned unless signing is configured via
    HPP_KEYSTORE_* env vars or an untracked keystore.properties (see app/build.gradle.kts).
.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts\build_apk.ps1 -Variant Release
#>
[CmdletBinding()]
param(
    [ValidateSet("Debug", "Release")]
    [string]$Variant = "Debug"
)

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "_common.ps1")

if (-not $env:JAVA_HOME -or -not (Test-Path -LiteralPath $env:JAVA_HOME)) {
    $jbrCandidates = @(
        $(if ($env:ProgramFiles) { Join-Path $env:ProgramFiles "Android\Android Studio\jbr" }),
        $(if ($env:LOCALAPPDATA) { Join-Path $env:LOCALAPPDATA "Programs\Android Studio\jbr" })
    ) | Where-Object { $_ -and (Test-Path -LiteralPath $_) }
    if ($jbrCandidates) { $env:JAVA_HOME = @($jbrCandidates)[0] }
}
$sdk = Get-AndroidSdkRoot
if ($sdk) {
    $env:ANDROID_HOME = $sdk
    $env:ANDROID_SDK_ROOT = $sdk
}

Write-Host "=== Hero Ping Pong VR: Build $Variant APK ===" -ForegroundColor Cyan
Write-Host "JAVA_HOME:     $env:JAVA_HOME"
Write-Host "ANDROID_HOME:  $env:ANDROID_HOME"

if (-not $env:JAVA_HOME) {
    Write-Host "Error: JDK not found. Set JAVA_HOME (JDK 17+)." -ForegroundColor Red
    exit 1
}

$gradlew = Join-Path $RepoRoot "gradlew.bat"
if (-not (Test-Path -LiteralPath $gradlew)) {
    Write-Host "Error: gradlew.bat not found in project root ($RepoRoot)." -ForegroundColor Red
    exit 1
}

$task = "assemble$Variant"
Push-Location -LiteralPath $RepoRoot
try {
    Write-Host "Running Gradle $task..." -ForegroundColor Yellow
    & $gradlew $task
    $code = $LASTEXITCODE
} finally {
    Pop-Location
}

$variantDir = $Variant.ToLowerInvariant()
if ($code -eq 0) {
    $outDir = Join-Path $RepoRoot "app\build\outputs\apk\$variantDir"
    Write-Host "Build successful! APK(s) in: $outDir" -ForegroundColor Green
    exit 0
}
Write-Host "Build failed with exit code $code" -ForegroundColor Red
exit $code
