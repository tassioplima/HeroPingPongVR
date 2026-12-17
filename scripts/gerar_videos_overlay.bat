@echo off
rem HERO PingPong VR - gera os videos com overlay (placar, km/h, RPM) a partir das gravacoes do Quest.
rem Duplo clique (ou atalho na area de trabalho). O Quest precisa estar conectado (cabo USB ou Wi-Fi ADB).
chcp 65001 >nul
title HERO PingPong VR - Overlay das gravacoes
cd /d "%~dp0.."

echo.
echo  ==============================================
echo     HERO PingPong VR - Overlay das gravacoes
echo  ==============================================
echo.

where adb >nul 2>nul
if errorlevel 1 (
    echo  [ERRO] adb nao encontrado no PATH. Instale o Android Platform Tools.
    goto :fim
)

adb devices | findstr /R /C:"device$" >nul
if errorlevel 1 (
    echo  [ERRO] Nenhum Quest conectado.
    echo         Ligue o Quest no cabo USB ^(ou no Wi-Fi ADB^) e tente de novo.
    goto :fim
)

set "QTD=1"
set /p "QTD=Quantos videos recentes processar? [Enter = 1]: "
echo.

python scripts\overlay_recording.py --latest %QTD%
if errorlevel 1 (
    echo.
    echo  Alguns videos nao foram gerados. Veja as mensagens acima.
    echo  ^(Videos gravados antes da versao com registro de eventos nao tem dados.^)
)

if exist "recordings\overlay" start "" explorer "recordings\overlay"

:fim
echo.
pause
