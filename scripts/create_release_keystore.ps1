<#
.SYNOPSIS
    Cria a chave de assinatura de RELEASE do Hero Ping Pong VR e gera o APK de release assinado.
.DESCRIPTION
    - Pede a senha de forma oculta (nunca aparece na tela nem no historico).
    - Guarda a chave FORA do repositorio: %USERPROFILE%\.heropingpong\heropingpong-release.keystore
    - Escreve keystore.properties na raiz do projeto (ja ignorado pelo git) para o Gradle assinar.
    - Gera app\build\outputs\apk\release\app-release.apk
    IMPORTANTE: faca BACKUP da chave e da senha. Sem elas voce NUNCA mais consegue publicar
    atualizacoes deste app na Meta Horizon Store (o pacote fica preso a esta assinatura).
.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts\create_release_keystore.ps1
#>
$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent $PSScriptRoot
$keyDir = Join-Path $env:USERPROFILE ".heropingpong"
$keyFile = Join-Path $keyDir "heropingpong-release.keystore"
$propsFile = Join-Path $repo "keystore.properties"
$alias = "heropingpong"

$keytool = @(
    $(if ($env:JAVA_HOME) { Join-Path $env:JAVA_HOME "bin\keytool.exe" }),
    (Join-Path $env:ProgramFiles "Android\Android Studio\jbr\bin\keytool.exe"),
    (Join-Path $env:LOCALAPPDATA "Programs\Android Studio\jbr\bin\keytool.exe")
) | Where-Object { $_ -and (Test-Path -LiteralPath $_) } | Select-Object -First 1
if (-not $keytool) { throw "keytool nao encontrado (instale o Android Studio)." }

Write-Host "=== Hero Ping Pong VR: chave de assinatura de release ===" -ForegroundColor Cyan

if (Test-Path -LiteralPath $keyFile) {
    Write-Host "Ja existe uma chave em $keyFile - ela sera REUSADA (nunca sobrescrevo a chave)." -ForegroundColor Yellow
    $sec = Read-Host "Senha da chave existente" -AsSecureString
} else {
    Write-Host "Crie uma senha forte (min. 8 caracteres). Guarde-a num gerenciador de senhas."
    $sec = Read-Host "Nova senha" -AsSecureString
    $sec2 = Read-Host "Repita a senha" -AsSecureString
    $p1 = [Runtime.InteropServices.Marshal]::PtrToStringBSTR([Runtime.InteropServices.Marshal]::SecureStringToBSTR($sec))
    $p2 = [Runtime.InteropServices.Marshal]::PtrToStringBSTR([Runtime.InteropServices.Marshal]::SecureStringToBSTR($sec2))
    if ($p1 -ne $p2) { throw "As senhas nao conferem." }
    if ($p1.Length -lt 8) { throw "Senha curta demais (minimo 8 caracteres)." }
    New-Item -ItemType Directory -Force -Path $keyDir | Out-Null
    $env:HPP_KS_PASS = $p1
    try {
        & $keytool -genkeypair -v -keystore $keyFile -storetype PKCS12 -alias $alias `
            -keyalg RSA -keysize 4096 -validity 10000 `
            -dname "CN=Hero Ping Pong VR, O=Hero Ping Pong VR" `
            -storepass:env HPP_KS_PASS -keypass:env HPP_KS_PASS
        if ($LASTEXITCODE -ne 0) { throw "keytool falhou ($LASTEXITCODE)." }
    } finally {
        Remove-Item Env:HPP_KS_PASS -ErrorAction SilentlyContinue
    }
    Write-Host "Chave criada: $keyFile" -ForegroundColor Green
}

$plain = [Runtime.InteropServices.Marshal]::PtrToStringBSTR([Runtime.InteropServices.Marshal]::SecureStringToBSTR($sec))
$env:HPP_KS_PASS = $plain
try {
    & $keytool -list -keystore $keyFile -storepass:env HPP_KS_PASS -alias $alias | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "Senha incorreta para $keyFile." }
} finally {
    Remove-Item Env:HPP_KS_PASS -ErrorAction SilentlyContinue
}

# keystore.properties (gitignored) - formato lido por app/build.gradle.kts
$keyPathProps = $keyFile.Replace("\", "/")
@(
    "# NAO COMMITAR (ja esta no .gitignore). Gerado por scripts/create_release_keystore.ps1",
    "storeFile=$keyPathProps",
    "storePassword=$plain",
    "keyAlias=$alias",
    "keyPassword=$plain"
) | Set-Content -LiteralPath $propsFile -Encoding ASCII
$plain = $null
Write-Host "keystore.properties escrito (fora do git)." -ForegroundColor Green

Write-Host ""
Write-Host "Gerando APK de release assinado..." -ForegroundColor Cyan
& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot "build_apk.ps1") -Variant Release
if ($LASTEXITCODE -ne 0) { throw "Build de release falhou." }

$apk = Join-Path $repo "app\build\outputs\apk\release\app-release.apk"
if (Test-Path -LiteralPath $apk) {
    Write-Host ""
    Write-Host "PRONTO: $apk" -ForegroundColor Green
    Write-Host "Agora envie esse APK para um canal de teste (ALPHA) no Meta Quest Developer Hub."
    Write-Host "LEMBRE: faca backup de $keyFile e da senha." -ForegroundColor Yellow
} else {
    Write-Host "APK de release nao encontrado (veja as mensagens do Gradle acima)." -ForegroundColor Red
}
