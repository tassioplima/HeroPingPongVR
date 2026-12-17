param(
    [Parameter(Mandatory=$true)]
    [ValidateSet("screenshot", "record", "trailer")]
    [string]$Action,

    [int]$Seconds = 25
)

$RootDir = "C:\Users\tassi\Documents\HeroPingPongVR"
$MediaDir = Join-Path $RootDir "docs\media"
$ScreenshotsDir = Join-Path $MediaDir "screenshots"
$RawDir = Join-Path $MediaDir "raw"

if (!(Test-Path $ScreenshotsDir)) { New-Item -ItemType Directory -Force -Path $ScreenshotsDir | Out-Null }
if (!(Test-Path $RawDir)) { New-Item -ItemType Directory -Force -Path $RawDir | Out-Null }

$Timestamp = Get-Date -Format "yyyyMMdd_HHmmss"

switch ($Action) {
    "screenshot" {
        Write-Host "[*] Capturando screenshot do Quest 2 via ADB..." -ForegroundColor Cyan
        $RawPath = Join-Path $ScreenshotsDir "raw_$Timestamp.png"
        $CleanPath = Join-Path $ScreenshotsDir "shot_$Timestamp.png"

        adb exec-out screencap -p > $RawPath
        if ((Get-Item $RawPath).Length -gt 100) {
            Write-Host "[*] Screenshot bruto salvo. Processando crop do olho esquerdo com Python/Pillow..." -ForegroundColor Yellow
            
            $PythonScript = @"
from PIL import Image
import sys

img_path = sys.argv[1]
out_path = sys.argv[2]

try:
    im = Image.open(img_path)
    w, h = im.size
    left_eye = im.crop((0, 0, int(w / 2), h))
    resized = left_eye.resize((1920, 1080), Image.Resampling.LANCZOS)
    resized.save(out_path, 'PNG')
    print('Successfully cropped and saved')
except Exception as e:
    print(f'Error: {e}')
    im.save(out_path, 'PNG')
"@
            $PyFile = Join-Path $RootDir "scripts\temp_crop.py"
            Set-Content -Path $PyFile -Value $PythonScript -Encoding UTF8
            python $PyFile $RawPath $CleanPath
            Remove-Item $PyFile -Force

            Write-Host "[+] Screenshot limpo pronto em: $CleanPath" -ForegroundColor Green
        } else {
            Write-Host "[-] Falha ao capturar screenshot (Quest conectado?)" -ForegroundColor Red
        }
    }

    "record" {
        Write-Host "[*] Iniciando gravação de gameplay do Quest 2 ($Seconds segundos)..." -ForegroundColor Cyan
        $RemotePath = "/sdcard/gameplay_temp.mp4"
        $LocalClip = Join-Path $RawDir "clip_$Timestamp.mp4"

        $Job = Start-Job -ScriptBlock {
            param($rPath)
            adb shell screenrecord --size 1920x1080 --bit-rate 16000000 $rPath
        } -ArgumentList $RemotePath

        Start-Sleep -Seconds $Seconds
        
        Write-Host "[*] Parando gravação e puxando arquivo para $LocalClip..." -ForegroundColor Yellow
        adb shell "pkill -2 screenrecord" 2>&1 | Out-Null
        Start-Sleep -Seconds 2
        
        adb pull $RemotePath $LocalClip
        adb shell rm $RemotePath

        if (Test-Path $LocalClip) {
            Write-Host "[+] Vídeo de gameplay salvo com sucesso em: $LocalClip" -ForegroundColor Green
        } else {
            Write-Host "[-] Falha ao puxar o clipe de vídeo." -ForegroundColor Red
        }
    }

    "trailer" {
        Write-Host "[*] Compilando Mini-Trailer e gerando assets para o GitHub..." -ForegroundColor Cyan
        
        $PythonScript = @"
import os
from PIL import Image, ImageDraw

shots_dir = r'$ScreenshotsDir'
media_dir = r'$MediaDir'

files = [os.path.join(shots_dir, f) for f in os.listdir(shots_dir) if f.startswith('shot_')]
if files:
    images = [Image.open(f).resize((960, 540)) for f in sorted(files)]
    gif_path = os.path.join(media_dir, 'gameplay_preview.gif')
    images[0].save(
        gif_path,
        save_all=True,
        append_images=images[1:],
        duration=1500,
        loop=0,
        optimize=True
    )
    print(f'GIF gerado com sucesso em {gif_path}')

banner = Image.new('RGB', (1200, 630), color=(15, 23, 42))
d = ImageDraw.Draw(banner)
d.rectangle([40, 40, 1160, 590], outline=(0, 242, 254), width=3)
d.text((80, 100), 'HERO PING PONG VR', fill=(255, 255, 254))
d.text((80, 180), '120Hz NATIVE OPENXR • MAGNUS PHYSICS 480Hz', fill=(0, 242, 254))
d.text((80, 260), 'Ping Pong the Animation Universe in Immersive VR', fill=(148, 163, 184))
banner_path = os.path.join(media_dir, 'hero_banner.png')
banner.save(banner_path)
print(f'Banner gerado em {banner_path}')
"@
        $PyFile = Join-Path $RootDir "scripts\temp_trailer.py"
        Set-Content -Path $PyFile -Value $PythonScript -Encoding UTF8
        python $PyFile
        Remove-Item $PyFile -Force

        Write-Host "[+] Processo de mídia concluído!" -ForegroundColor Green
    }
}
