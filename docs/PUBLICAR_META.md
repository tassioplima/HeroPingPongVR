# Publicar no Meta Horizon (canal de teste) — e fazer o ícone/capa aparecer no Quest

Na biblioteca do Quest, jogos VR instalados por cabo ("Fontes desconhecidas") aparecem **sem arte**:
o card usa as imagens do **cadastro do app** no painel da Meta, não o `ic_launcher` do APK.
Para aparecer com ícone e capa, o jogo precisa ser instalado por um **canal de release** do painel.

## 1. Chave de assinatura + APK de release (uma vez)

```powershell
powershell -ExecutionPolicy Bypass -File scripts\create_release_keystore.ps1
```

- Pede uma senha (oculta), cria a chave em `%USERPROFILE%\.heropingpong\heropingpong-release.keystore`
  e gera `app\build\outputs\apk\release\app-release.apk`.
- **Faça backup da chave e da senha.** Sem elas não dá para publicar atualizações deste app nunca mais.
- Próximas versões: só `scripts\build_apk.ps1 -Variant Release` (a chave já fica configurada).
- Cada envio precisa de `versionCode` maior (sobe `appVersionPatch` em `app/build.gradle.kts`).

## 2. Imagens do cadastro

Geradas em `docs/media/store/` (`python scripts/generate_store_art.py`):

| Arquivo | Tamanho | Campo no painel |
|---|---|---|
| `icon_512.png` | 512x512 | Icon |
| `cover_landscape_2560.png` | 2560x1440 | Cover Art (Landscape) |
| `cover_square_1440.png` | 1440x1440 | Cover Art (Square) |
| `cover_portrait_1008.png` | 1008x1440 | Cover Art (Portrait) |
| `hero_3000x900.png` | 3000x900 | Hero Art |

No painel (developer.oculus.com → seu app → **Store / Assets**), envie cada imagem no campo
correspondente. Se o painel pedir outro tamanho, rode o script de novo ajustando o tamanho.

## 3. Enviar o APK para um canal ALPHA

1. Instale o **Meta Quest Developer Hub (MQDH)** e entre com a sua conta de desenvolvedor.
2. MQDH → **App Distribution** → escolha o app → **Upload** → selecione `app-release.apk`
   → canal **ALPHA**.
3. No painel, em **Release Channels → ALPHA**, adicione o seu e-mail (o da conta do Quest) como testador.

## 4. Instalar pelo canal no Quest

1. **Desinstale a versão de debug** (assinatura diferente impede a atualização):
   `adb uninstall com.heropingpong.vr` (apaga as configurações locais do jogo).
2. No Quest: Biblioteca → o jogo aparece com a arte do cadastro → **Instalar**.

> Depois disso, instalar um APK de **debug** por cabo vai falhar (assinatura diferente). Para testar
> builds de desenvolvimento, desinstale a versão do canal antes, ou gere sempre release assinado.
