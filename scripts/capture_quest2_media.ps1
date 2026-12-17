<#
.SYNOPSIS
    Captures screenshots / gameplay clips from a Meta Quest via adb and builds README media.
.PARAMETER Action
    screenshot | record | trailer
.PARAMETER Seconds
    Recording length for -Action record (1..180, Android screenrecord limit).
.PARAMETER Serial
    adb serial; required when several devices are attached (or set $env:ANDROID_SERIAL).
.NOTES
    Requires Python 3 + Pillow for screenshot cropping and trailer generation.
    Raw captures go to docs/media/raw and docs/media/screenshots/raw_* (gitignored).
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [ValidateSet("screenshot", "record", "trailer")]
    [string]$Action,

    [ValidateRange(1, 180)]
    [int]$Seconds = 25,

    [string]$Serial
)

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "_common.ps1")

$MediaDir = Join-Path $RepoRoot "docs\media"
$ScreenshotsDir = Join-Path $MediaDir "screenshots"
$RawDir = Join-Path $MediaDir "raw"
foreach ($d in @($ScreenshotsDir, $RawDir)) {
    if (-not (Test-Path -LiteralPath $d)) { New-Item -ItemType Directory -Force -Path $d | Out-Null }
}
$Timestamp = Get-Date -Format "yyyyMMdd_HHmmss"

function Get-Python {
    foreach ($name in @("python", "py", "python3")) {
        $cmd = Get-Command $name -ErrorAction SilentlyContinue
        if ($cmd) { return $cmd.Source }
    }
    throw "Python 3 not found on PATH (needed for Pillow image processing)."
}

# Writes a temporary Python script outside the repo, runs it with arguments, then deletes it.
function Invoke-PythonSnippet {
    param([string]$Code, [string[]]$Arguments)
    $py = Get-Python
    $tmp = Join-Path ([System.IO.Path]::GetTempPath()) ("hpp_media_{0}.py" -f [guid]::NewGuid().ToString("N"))
    Set-Content -LiteralPath $tmp -Value $Code -Encoding UTF8
    try {
        & $py $tmp @Arguments
        if ($LASTEXITCODE -ne 0) { throw "Python step failed with exit code $LASTEXITCODE." }
    } finally {
        Remove-Item -LiteralPath $tmp -Force -ErrorAction SilentlyContinue
    }
}

function Get-Device {
    $adb = Resolve-Adb
    $dev = Select-AdbDevice -Adb $adb -Serial $Serial
    return @($adb, $dev)
}

try {
    switch ($Action) {
        "screenshot" {
            $adb, $dev = Get-Device
            Write-Host "[*] Capturing Quest screenshot via adb ($dev)..." -ForegroundColor Cyan
            $RawPath = Join-Path $ScreenshotsDir "raw_$Timestamp.png"
            $CleanPath = Join-Path $ScreenshotsDir "shot_$Timestamp.png"
            $Remote = "/sdcard/hpp_screencap_$Timestamp.png"

            # NOTE: do not use 'adb exec-out screencap -p > file' - Windows PowerShell re-encodes
            # redirected native output as text and corrupts the PNG. Capture on-device and pull.
            & $adb -s $dev shell screencap -p $Remote
            if ($LASTEXITCODE -ne 0) { throw "screencap failed (exit $LASTEXITCODE)." }
            & $adb -s $dev pull $Remote "$RawPath"
            $pullCode = $LASTEXITCODE
            & $adb -s $dev shell rm -f $Remote | Out-Null
            if ($pullCode -ne 0 -or -not (Test-Path -LiteralPath $RawPath) -or (Get-Item -LiteralPath $RawPath).Length -le 100) {
                throw "Screenshot capture failed (is the headset awake and connected?)."
            }

            Write-Host "[*] Cropping left eye to 1920x1080 with Pillow..." -ForegroundColor Yellow
            $code = @"
import sys
from PIL import Image
img_path, out_path = sys.argv[1], sys.argv[2]
im = Image.open(img_path)
try:
    w, h = im.size
    left_eye = im.crop((0, 0, int(w / 2), h))
    left_eye.resize((1920, 1080), Image.Resampling.LANCZOS).save(out_path, 'PNG')
    print('Cropped and saved')
except Exception as e:
    print(f'Crop failed ({e}); saving uncropped copy')
    im.save(out_path, 'PNG')
"@
            Invoke-PythonSnippet -Code $code -Arguments @($RawPath, $CleanPath)
            Write-Host "[+] Screenshot ready: $CleanPath" -ForegroundColor Green
        }

        "record" {
            $adb, $dev = Get-Device
            Write-Host "[*] Recording Quest gameplay for $Seconds s ($dev)..." -ForegroundColor Cyan
            $RemotePath = "/sdcard/hpp_gameplay_$Timestamp.mp4"
            $LocalClip = Join-Path $RawDir "clip_$Timestamp.mp4"

            $job = Start-Job -ScriptBlock {
                param($adbExe, $serial, $rPath, $secs)
                & $adbExe -s $serial shell screenrecord --time-limit $secs --size 1920x1080 --bit-rate 16000000 $rPath
            } -ArgumentList $adb, $dev, $RemotePath, $Seconds

            Wait-Job -Job $job -Timeout ($Seconds + 15) | Out-Null
            if ($job.State -eq 'Running') {
                & $adb -s $dev shell "pkill -2 screenrecord" | Out-Null
                Start-Sleep -Seconds 2
            }
            Remove-Job -Job $job -Force

            Write-Host "[*] Pulling clip to $LocalClip ..." -ForegroundColor Yellow
            & $adb -s $dev pull $RemotePath "$LocalClip"
            $pullCode = $LASTEXITCODE
            & $adb -s $dev shell rm -f $RemotePath | Out-Null
            if ($pullCode -ne 0 -or -not (Test-Path -LiteralPath $LocalClip)) {
                throw "Failed to pull the gameplay clip."
            }
            Write-Host "[+] Gameplay clip saved: $LocalClip" -ForegroundColor Green
        }

        "trailer" {
            Write-Host "[*] Building preview GIF and banner for the README..." -ForegroundColor Cyan
            $code = @"
import os, sys
from PIL import Image, ImageDraw
shots_dir, media_dir = sys.argv[1], sys.argv[2]
files = sorted(os.path.join(shots_dir, f) for f in os.listdir(shots_dir) if f.startswith('shot_'))
if files:
    images = [Image.open(f).resize((960, 540)) for f in files]
    gif_path = os.path.join(media_dir, 'gameplay_preview.gif')
    images[0].save(gif_path, save_all=True, append_images=images[1:], duration=1500, loop=0, optimize=True)
    print(f'GIF written: {gif_path}')
else:
    print('No shot_*.png screenshots found; GIF not regenerated.')
banner = Image.new('RGB', (1200, 630), color=(15, 23, 42))
d = ImageDraw.Draw(banner)
d.rectangle([40, 40, 1160, 590], outline=(0, 242, 254), width=3)
d.text((80, 100), 'HERO PING PONG VR', fill=(255, 255, 254))
d.text((80, 180), 'NATIVE OPENXR - 480Hz MAGNUS PHYSICS - UP TO 120Hz', fill=(0, 242, 254))
d.text((80, 260), 'Anime-styled table tennis in immersive VR', fill=(148, 163, 184))
banner_path = os.path.join(media_dir, 'hero_banner.png')
banner.save(banner_path)
print(f'Banner written: {banner_path}')
"@
            Invoke-PythonSnippet -Code $code -Arguments @($ScreenshotsDir, $MediaDir)
            Write-Host "[+] Media generation complete." -ForegroundColor Green
        }
    }
} catch {
    Write-Host "[-] Error: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
}
exit 0
